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
  mailbox?: number;
  error?: string;
}

let sharedSocket: Socket | null = null;
let currentStatus: LightSocketStatus = "disconnected";
const statusListeners = new Set<(status: LightSocketStatus) => void>();

function notifyStatus(next: LightSocketStatus): void {
  if (currentStatus === next) return;
  currentStatus = next;
  for (const listener of statusListeners) {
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
 * Quietly pre-warms the Socket.IO connection so swipe-up dispatch has minimal latency.
 */
export function prewarmLightSocket(): void {
  const socket = getOrCreateSocket();
  if (socket && !socket.connected) {
    notifyStatus("connecting");
    socket.connect();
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
 * that the message was validated and relayed to `esp-msg`.
 */
export function emitClientLightMessageWithAck(
  ledValues: number[],
  mailbox: MailboxNumber,
  timeoutMs = 8000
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
        resolve(ack);
      } else {
        resolve({ ok: true, mailbox });
      }
    });
  });
}
