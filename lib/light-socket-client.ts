"use client";

import { io, Socket } from "socket.io-client";
import { normalize30Channels } from "@/lib/esp32-light-channel";
import type { MailboxNumber } from "@/lib/image-library-api";

const DEFAULT_SOCKET_SERVER_URL = "https://light-msg-server.nosidehere.space";

export type LightSocketStatus =
  | "disconnected"
  | "connecting"
  | "connected"
  | "error";

export interface ClientMsgPayload {
  mailbox: MailboxNumber;
  ledValues: number[];
}

export interface ClientMsgAckResult {
  ok: boolean;
  busy?: boolean;
  remainingMs?: number;
  mailbox?: number | null;
  durationMs?: number;
  error?: string;
}

export interface LightChannelBusyState {
  busy: boolean;
  /** Remaining ms reported at last server update */
  remainingMs: number;
  /** Client-local Date.now() epoch when the lock expires (0 when idle) */
  busyUntilClientMs: number;
  mailbox: number | null;
  durationMs: number;
}

interface RawServerLightStatus {
  busy?: boolean;
  remainingMs?: number;
  mailbox?: number | null;
  durationMs?: number;
}

let sharedSocket: Socket | null = null;
let currentStatus: LightSocketStatus = "disconnected";
let currentBusyState: LightChannelBusyState = {
  busy: false,
  remainingMs: 0,
  busyUntilClientMs: 0,
  mailbox: null,
  durationMs: 13200,
};

const statusListeners = new Set<(status: LightSocketStatus) => void>();
const busyListeners = new Set<(state: LightChannelBusyState) => void>();

function notifyStatus(next: LightSocketStatus): void {
  if (currentStatus === next) return;
  currentStatus = next;
  for (const listener of statusListeners) {
    listener(next);
  }
}

function applyServerBusyStatus(raw?: RawServerLightStatus | null): void {
  const remainingMs = Math.max(0, Math.round(Number(raw?.remainingMs ?? 0)));
  const busy = Boolean(raw?.busy) && remainingMs > 0;
  const durationMs =
    typeof raw?.durationMs === "number" && raw.durationMs > 0
      ? raw.durationMs
      : currentBusyState.durationMs;
  const next: LightChannelBusyState = {
    busy,
    remainingMs,
    busyUntilClientMs: busy ? Date.now() + remainingMs : 0,
    mailbox:
      busy && typeof raw?.mailbox === "number" ? raw.mailbox : null,
    durationMs,
  };
  currentBusyState = next;
  for (const listener of busyListeners) {
    listener(next);
  }
}

export function getLightSocketServerUrl(): string {
  const configured = (process.env.NEXT_PUBLIC_SOCKET_URL ?? "")
    .trim()
    .replace(/\/+$/, "");
  return configured || DEFAULT_SOCKET_SERVER_URL;
}

function getOrCreateSocket(): Socket | null {
  if (typeof window === "undefined") return null;
  if (!sharedSocket) {
    notifyStatus("connecting");
    const socket = io(getLightSocketServerUrl(), {
      transports: ["websocket", "polling"],
      reconnection: true,
      reconnectionAttempts: Infinity,
      reconnectionDelay: 1500,
      reconnectionDelayMax: 8000,
      timeout: 10000,
    });

    socket.on("connect", () => {
      notifyStatus("connected");
      socket.emit("get-light-status", (status?: RawServerLightStatus) => {
        if (status) applyServerBusyStatus(status);
      });
    });
    socket.on("disconnect", () => {
      notifyStatus("disconnected");
    });
    socket.on("connect_error", () => {
      notifyStatus("error");
    });
    socket.io.on("reconnect_attempt", () => {
      notifyStatus("connecting");
    });
    socket.on("light-status", (status?: RawServerLightStatus) => {
      applyServerBusyStatus(status);
    });

    sharedSocket = socket;
  }
  return sharedSocket;
}

/**
 * Subscribes to live Socket.IO connection status updates and initiates connection.
 */
export function subscribeLightSocketStatus(
  listener: (status: LightSocketStatus) => void
): () => void {
  statusListeners.add(listener);
  const socket = getOrCreateSocket();
  if (socket?.connected) {
    currentStatus = "connected";
  }
  listener(currentStatus);

  return () => {
    statusListeners.delete(listener);
  };
}

/**
 * Subscribes to server-broadcasted global light channel busy/idle state.
 */
export function subscribeLightChannelBusyStatus(
  listener: (state: LightChannelBusyState) => void
): () => void {
  busyListeners.add(listener);
  const socket = getOrCreateSocket();
  if (socket?.connected) {
    socket.emit("get-light-status", (status?: RawServerLightStatus) => {
      if (status) applyServerBusyStatus(status);
    });
  }
  // Emit current snapshot (refreshing remainingMs against Date.now())
  const rem = Math.max(0, currentBusyState.busyUntilClientMs - Date.now());
  listener({
    ...currentBusyState,
    busy: currentBusyState.busy && rem > 0,
    remainingMs: rem,
  });

  return () => {
    busyListeners.delete(listener);
  };
}

/**
 * Quietly pre-warms the Socket.IO connection so swipe-up dispatch has minimal latency.
 */
export function prewarmLightSocket(): void {
  const socket = getOrCreateSocket();
  if (socket && !socket.connected) {
    notifyStatus("connecting");
    socket.connect();
  } else if (socket?.connected) {
    socket.emit("get-light-status", (status?: RawServerLightStatus) => {
      if (status) applyServerBusyStatus(status);
    });
  }
}

/**
 * Emits `client-msg` to the Socket.IO server with the 30-CH sampled values (0..255)
 * and chosen target mailbox (1..5). The server relays it to ESP32 via `esp-msg`.
 */
export function emitClientLightMessage(
  ledValues: number[],
  mailbox: MailboxNumber
): void {
  const socket = getOrCreateSocket();
  if (!socket) return;

  const payload: ClientMsgPayload = {
    mailbox,
    ledValues: normalize30Channels(ledValues),
  };

  if (!socket.connected) {
    socket.connect();
  }
  socket.emit("client-msg", payload);
}

/**
 * Emits `client-msg` and awaits the server's Socket.IO acknowledgement confirming
 * that the message acquired the global light lock and was relayed to `esp-msg`.
 */
export function emitClientLightMessageWithAck(
  ledValues: number[],
  mailbox: MailboxNumber,
  timeoutMs = 5000
): Promise<ClientMsgAckResult> {
  const socket = getOrCreateSocket();
  if (!socket) {
    return Promise.resolve({ ok: false, error: "僅能在瀏覽器環境執行" });
  }

  const payload: ClientMsgPayload = {
    mailbox,
    ledValues: normalize30Channels(ledValues),
  };

  if (!socket.connected) {
    notifyStatus("connecting");
    socket.connect();
  }

  return new Promise<ClientMsgAckResult>((resolve) => {
    let settled = false;
    const timer = window.setTimeout(() => {
      if (settled) return;
      settled = true;
      resolve({
        ok: false,
        error: "等待伺服器回應逾時，請確認 Socket.IO 伺服器已啟動並連線",
      });
    }, timeoutMs);

    socket.emit("client-msg", payload, (ack?: ClientMsgAckResult) => {
      if (settled) return;
      settled = true;
      window.clearTimeout(timer);
      if (ack && typeof ack.ok === "boolean") {
        if (!ack.ok && ack.busy) {
          applyServerBusyStatus({
            busy: true,
            remainingMs: ack.remainingMs ?? 5000,
            mailbox: ack.mailbox ?? null,
          });
        }
        resolve(ack);
      } else {
        resolve({ ok: true, mailbox });
      }
    });
  });
}
