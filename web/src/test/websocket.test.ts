import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";

vi.mock("@/lib/api", () => ({ api: { getDebug: vi.fn(() => Promise.resolve({})) } }));
import { api } from "@/lib/api";
import { KilnWebSocket } from "@/lib/websocket";

class FakeSocket {
  static OPEN = 1;
  static all: FakeSocket[] = [];
  readyState = 0;
  sent: string[] = [];
  onopen?: () => void;
  onmessage?: (e: { data: string }) => void;
  onclose?: (() => void) | null;
  constructor(public url: string) {
    FakeSocket.all.push(this);
  }
  open() {
    this.readyState = 1;
    this.onopen?.();
  }
  send(s: string) {
    this.sent.push(s);
  }
  close() {
    this.readyState = 3;
    this.onclose?.();
  }
}

describe("KilnWebSocket", () => {
  beforeEach(() => {
    vi.useFakeTimers();
    vi.stubGlobal("WebSocket", FakeSocket);
    FakeSocket.all = [];
    vi.mocked(api.getDebug).mockClear();
  });
  afterEach(() => {
    vi.useRealTimers();
    vi.unstubAllGlobals();
  });

  it("sends the token and tells when a command can not be sent", () => {
    const k = new KilnWebSocket("abc");
    k.connect();
    expect(FakeSocket.all[0].url).toContain("/ws?token=abc");
    expect(k.sendCommand("stop")).toBe(false);
    FakeSocket.all[0].open();
    expect(k.sendCommand("stop")).toBe(true);
    k.disconnect();
  });

  it("checks the session when refused, not when a working connection drops", () => {
    const k = new KilnWebSocket("old");
    k.connect();
    FakeSocket.all[0].close();
    expect(api.getDebug).toHaveBeenCalledTimes(1);
    vi.advanceTimersByTime(3000);
    FakeSocket.all[1].open();
    FakeSocket.all[1].close();
    expect(api.getDebug).toHaveBeenCalledTimes(1);
    k.disconnect();
  });

  it("reconnects when the kiln is silent, not while it talks", () => {
    const k = new KilnWebSocket("abc");
    k.connect();
    FakeSocket.all[0].open();
    for (let i = 0; i < 20; i++) {
      vi.advanceTimersByTime(2000);
      FakeSocket.all[0].onmessage?.({ data: '{"type":"state"}' });
    }
    expect(FakeSocket.all.length).toBe(1);
    vi.advanceTimersByTime(20000);
    expect(FakeSocket.all.length).toBe(2);
    k.disconnect();
    vi.advanceTimersByTime(60000);
    expect(FakeSocket.all.length).toBe(2);
  });
});
