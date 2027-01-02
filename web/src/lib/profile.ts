// Firing program files: one step per line, temperature:ramp:hold (°C:minutes:minutes), comments after #.
// Same rules as ESP32Kiln_profile.h, which has the last word when the file is sent.

export const MAX_STEPS = 40;
export const MAX_TIME = 9999;
export const MAX_NAME = 15; // without .txt
export const MAX_FILE_SIZE = 10240;

export interface ProfileStep {
  id: number;
  temp: string;
  ramp: string;
  hold: string;
  comment: string;
}

export interface Profile {
  description: string;
  notes: string;
  steps: ProfileStep[];
}

let lastId = 0;

export function newStep(temp = "", ramp = "", hold = "", comment = ""): ProfileStep {
  return { id: ++lastId, temp, ramp, hold, comment };
}

/** Bad steps are kept as they are, so that they can be corrected in the editor */
export function parseProfile(text: string): Profile {
  const comments: string[] = [];
  const steps: ProfileStep[] = [];
  for (const raw of text.replace(/^\uFEFF/, "").split(/\r?\n/)) {
    const line = raw.trim();
    if (!line) continue;
    if (line.startsWith("#")) {
      comments.push(line.slice(1).trim());
      continue;
    }
    const hash = line.indexOf("#");
    const numbers = (hash < 0 ? line : line.slice(0, hash)).trim();
    const [temp, ramp = "", ...hold] = numbers.split(":");
    steps.push(newStep(temp, ramp, hold.join(":"), hash < 0 ? "" : line.slice(hash + 1).trim()));
  }
  const [description = "", ...notes] = comments;
  return { description, notes: notes.join("\n"), steps };
}

const oneLine = (s: string) => s.replace(/\s+/g, " ").trim();

export function formatProfile(p: Profile): string {
  const notes = p.notes.split(/\r?\n/).map(oneLine);
  while (notes.length && !notes[notes.length - 1]) notes.pop();
  const lines = [`# ${oneLine(p.description)}`, ...notes.map((n) => `# ${n}`.trim())];
  for (const s of p.steps) {
    const comment = oneLine(s.comment);
    lines.push(`${+s.temp}:${+s.ramp}:${+s.hold}${comment ? ` # ${comment}` : ""}`);
  }
  return lines.join("\n") + "\n";
}

const isNumber = (s: string, max: number) => /^\d{1,4}$/.test(s.trim()) && +s <= max;
export const isTemp = (s: string) => isNumber(s, 9999);
export const isTime = (s: string) => isNumber(s, MAX_TIME);

/** What is wrong, in words, or null */
export function profileError(p: Profile): string | null {
  if (!oneLine(p.description)) return "Enter a description";
  if (!p.steps.length) return "Add at least one step";
  if (p.steps.length > MAX_STEPS) return `No more than ${MAX_STEPS} steps`;
  const bad = p.steps.findIndex((s) => !isTemp(s.temp) || !isTime(s.ramp) || !isTime(s.hold));
  if (bad >= 0) return `Step ${bad + 1}: enter whole numbers, up to ${MAX_TIME} minutes`;
  if (new TextEncoder().encode(formatProfile(p)).length > MAX_FILE_SIZE) return "The program is too long, shorten the notes";
  return null;
}

/** base: file name without .txt */
export function nameError(base: string): string | null {
  if (!base) return "Enter a name";
  if (base.length > MAX_NAME) return `Name: no more than ${MAX_NAME} characters`;
  if (!/^[A-Za-z0-9._]+$/.test(base)) return "Name: only letters without accents, digits, . and _";
  return null;
}

/** The kiln answers with a line of the file, the editor shows steps */
export function lineToStep(message: string, text: string): string {
  const m = /^Line (\d+): /.exec(message);
  if (!m) return message;
  const before = text.split("\n").slice(0, +m[1]).filter((l) => l && !l.startsWith("#"));
  return before.length ? `Step ${before.length}: ${message.slice(m[0].length)}` : message;
}

export function totalMinutes(steps: ProfileStep[]): number {
  return steps.reduce((sum, s) => sum + (isTime(s.ramp) ? +s.ramp : 0) + (isTime(s.hold) ? +s.hold : 0), 0);
}

export function formatDuration(minutes: number): string {
  return `${Math.floor(minutes / 60)} h ${String(minutes % 60).padStart(2, "0")} min`;
}

/** Curve from room temperature, up to the first step that is not filled in */
export function profileCurve(steps: ProfileStep[]): { time: number; setpoint: number }[] {
  const points = [{ time: 0, setpoint: 20 }];
  let time = 0;
  for (const s of steps) {
    if (!isTemp(s.temp) || !isTime(s.ramp) || !isTime(s.hold)) break;
    time += +s.ramp;
    points.push({ time, setpoint: +s.temp });
    time += +s.hold;
    points.push({ time, setpoint: +s.temp });
  }
  return points;
}

/** Files of Windows editors are not always in UTF-8: the kiln accepts only that */
export function decodeText(data: ArrayBuffer): string {
  let text: string;
  try {
    text = new TextDecoder("utf-8", { fatal: true }).decode(data);
  } catch {
    text = new TextDecoder("windows-1252").decode(data);
  }
  return text.replace(/^\uFEFF/, "").replace(/\r\n/g, "\n");
}
