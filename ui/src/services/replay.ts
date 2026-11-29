export type ReplaySpeed = 1 | 2 | 5 | 10 | 25 | 50 | 'MAX';
export const REPLAY_SPEEDS: ReplaySpeed[] = [1, 2, 5, 10, 25, 50, 'MAX'];

export function parseReplayTime(value: string): number | null {
  if (!/^(?:[01]\d|2[0-3]):[0-5]\d$/.test(value)) return null;
  return Number(value.slice(0, 2)) * 3600 + Number(value.slice(3)) * 60;
}
