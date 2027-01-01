import { api } from "@/lib/api";

export interface KilnState {
  type: "state";
  kiln_temp: number;
  set_temp: number;
  int_temp: number;
  case_temp: number;
  sensor_ok: boolean;
  error_text: string;
  heat_pct: number;
  temp_incr: number;
  step: number;
  step_total: number;
  step_label: string;
  status: number;
  status_name: string;
  program_name: string;
  curr_time: string;
  prog_start: string;
  prog_end: string;
}

export interface AckMessage {
  type: "ack";
  action: string;
  ok: boolean;
  error?: string;
}

type WsMessage = KilnState | AckMessage;
type StateCallback = (state: KilnState) => void;
type AckCallback = (ack: AckMessage) => void;

// The kiln sends its state every 2 seconds. Nothing for this long: it was restarted or unplugged, which closes nothing here
const SILENCE_MS = 12000;

export class KilnWebSocket {
  private ws: WebSocket | null = null;
  private watchTimer: ReturnType<typeof setInterval> | null = null;
  private lastSeen = 0;
  private reconnectTimer: ReturnType<typeof setTimeout> | null = null;
  private stateListeners: Set<StateCallback> = new Set();
  private ackListeners: Set<AckCallback> = new Set();
  private token: string;

  constructor(token: string) {
    this.token = token;
  }

  connect(): void {
    if (this.ws?.readyState === WebSocket.OPEN) return;

    const protocol = window.location.protocol === "https:" ? "wss:" : "ws:";
    const url = `${protocol}//${window.location.host}/ws?token=${this.token}`;
    this.ws = new WebSocket(url);
    this.lastSeen = Date.now();
    if (!this.watchTimer) this.watchTimer = setInterval(() => this.checkAlive(), 3000);
    let opened = false;
    this.ws.onopen = () => {
      opened = true;
    };

    this.ws.onmessage = (event) => {
      this.lastSeen = Date.now();
      try {
        const msg: WsMessage = JSON.parse(event.data);
        if (msg.type === "state") {
          this.stateListeners.forEach((cb) => cb(msg));
        } else if (msg.type === "ack") {
          this.ackListeners.forEach((cb) => cb(msg));
        }
      } catch {
        // ignore malformed messages
      }
    };

    this.ws.onclose = () => {
      // Refused: the browser does not say why. If the session has ended (kiln restarted), this call leads to the login page
      if (!opened) api.getDebug().catch(() => {});
      this.scheduleReconnect();
    };

    this.ws.onerror = () => {
      this.ws?.close();
    };
  }

  private checkAlive(): void {
    if (!this.ws || Date.now() - this.lastSeen < SILENCE_MS) return;
    this.ws.onclose = null;   // closing a dead connection can take minutes
    this.ws.close();
    this.ws = null;
    this.scheduleReconnect();
  }

  disconnect(): void {
    if (this.watchTimer) {
      clearInterval(this.watchTimer);
      this.watchTimer = null;
    }
    if (this.reconnectTimer) {
      clearTimeout(this.reconnectTimer);
      this.reconnectTimer = null;
    }
    if (this.ws) this.ws.onclose = null;   // wanted: do not reconnect
    this.ws?.close();
    this.ws = null;
  }

  // Returns false if the kiln is not connected: the command is lost
  sendCommand(action: string): boolean {
    if (this.ws?.readyState !== WebSocket.OPEN) return false;
    this.ws.send(JSON.stringify({ type: "command", action }));
    return true;
  }

  onState(cb: StateCallback): () => void {
    this.stateListeners.add(cb);
    return () => this.stateListeners.delete(cb);
  }

  onAck(cb: AckCallback): () => void {
    this.ackListeners.add(cb);
    return () => this.ackListeners.delete(cb);
  }

  private scheduleReconnect(): void {
    if (this.reconnectTimer) return;
    this.reconnectTimer = setTimeout(() => {
      this.reconnectTimer = null;
      this.connect();
    }, 3000);
  }
}
