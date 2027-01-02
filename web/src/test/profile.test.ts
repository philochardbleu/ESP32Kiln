import { describe, expect, it } from "vitest";
import { decodeText, formatProfile, lineToStep, nameError, newStep, parseProfile, profileCurve, profileError, totalMinutes } from "@/lib/profile";

const FILE = "# Émail à 1200 °C\n# œuvre d'été\n#\n# autre note\n95:30:20\n600:100:30 # palier\n";

describe("program files", () => {
  it("keeps everything when a file is opened and saved", () => {
    const p = parseProfile(FILE);
    expect(p.description).toBe("Émail à 1200 °C");
    expect(p.steps.map((s) => [s.temp, s.ramp, s.hold, s.comment])).toEqual([["95", "30", "20", ""], ["600", "100", "30", "palier"]]);
    expect(formatProfile(p)).toBe(FILE);
    expect(formatProfile(parseProfile("\uFEFF" + FILE.replace(/\n/g, "\r\n")))).toBe(FILE);
  });

  it("finds what is missing or wrong", () => {
    const p = parseProfile(FILE);
    expect(profileError(p)).toBeNull();
    expect(profileError({ ...p, description: " " })).toMatch(/description/);
    expect(profileError({ ...p, steps: [] })).toMatch(/at least one/);
    for (const bad of [["", "1", "1"], ["600.5", "1", "1"], ["600", "-1", "1"], ["600", "1", "1:2"], ["600", "1", ""]])
      expect(profileError({ ...p, steps: [p.steps[0], newStep(...bad)] })).toMatch(/^Step 2/);
    expect(profileError({ ...p, steps: Array.from({ length: 41 }, () => newStep("1", "1", "1")) })).toMatch(/40/);
    expect(profileError({ ...p, notes: "é".repeat(6000) })).toMatch(/too long/);
  });

  it("can't break the file with a line break or a number with zeros", () => {
    const p = { description: "a\n95:1:1", notes: "", steps: [newStep("0095", "01", "2", "x\ny")] };
    expect(formatProfile(p)).toBe("# a 95:1:1\n95:1:2 # x y\n");
  });

  it("checks names", () => {
    expect(nameError("Biscuit_1000.v2")).toBeNull();
    for (const bad of ["", "émail", "a b", "a/b", "1234567890123456"]) expect(nameError(bad)).not.toBeNull();
  });

  it("translates the line of an error into a step", () => {
    expect(lineToStep("Line 6: too hot", FILE)).toBe("Step 2: too hot");
    expect(lineToStep("Not saved", FILE)).toBe("Not saved");
  });

  it("reads files of old Windows editors", () => {
    expect(decodeText(new Uint8Array([0x23, 0xe9, 13, 10]).buffer)).toBe("#é\n");
    expect(decodeText(new TextEncoder().encode("\uFEFF#é").buffer as ArrayBuffer)).toBe("#é");
  });

  it("computes the duration and the curve", () => {
    const { steps } = parseProfile(FILE);
    expect(totalMinutes(steps)).toBe(180);
    expect(profileCurve(steps).at(-1)).toEqual({ time: 180, setpoint: 600 });
  });
});
