export interface DetectionItem {
  label: string;
  status: "Known" | "Intruder";
  score: number;
  box: [number, number, number, number];
}

export type EventStatus =
  | "Known"
  | "Intruder"
  | "Bell"
  | "PinOk"
  | "PinLockout"
  | "RemoteUnlock"
  | "DeviceStatus";

export interface SystemStatus {
  camOnline: boolean;
  esp32dOnline: boolean;
  mqttConnected: boolean;
  telegramConfigured: boolean;
  fps: number;
  inferMs: number;
  locked: boolean;
  unlockRemainingSec: number;
  alarm: boolean;
  lockoutSec: number;
  expression: string;
  flash: boolean;
  offlinePinReady: boolean;
  faceState: string;
  faceVerifyLabel: string;
  faceProgressPct: number;
  tunnelUrl: string;
  detections: DetectionItem[];
}

export interface EnrolledFace {
  id: number;
  name: string;
  photoUrl: string;
  createdAt: string;
}

export interface DetectionEvent {
  id: number;
  label: string;
  status: EventStatus;
  score: number;
  snapshotUrl: string;
  createdAt: string;
}

async function requestJson<T>(url: string, init?: RequestInit): Promise<T> {
  const res = await fetch(url, {
    credentials: "include",
    ...init,
  });
  const data = await res.json().catch(() => ({}));
  if (!res.ok) {
    throw new Error(typeof data.detail === "string" ? data.detail : `HTTP ${res.status}`);
  }
  return data as T;
}

export const api = {
  authMe: () => requestJson<{ authenticated: boolean }>("/api/auth/me"),
  login: (pin: string) =>
    requestJson<{ ok: boolean }>("/api/auth/login", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ pin }),
    }),
  logout: () => requestJson<{ ok: boolean }>("/api/auth/logout", { method: "POST" }),
  getStatus: () => requestJson<SystemStatus>("/api/status"),
  unlockDoor: () => requestJson<{ ok: boolean; sent: boolean }>("/api/door/unlock", { method: "POST" }),
  lockDoor: () => requestJson<{ ok: boolean; sent: boolean }>("/api/door/lock", { method: "POST" }),
  setAlarm: (enabled: boolean) =>
    requestJson<{ ok: boolean; sent: boolean; alarm: boolean }>("/api/door/alarm", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ enabled }),
    }),
  setFlash: (enabled: boolean) =>
    requestJson<{ ok: boolean; sent: boolean; flash: boolean }>("/api/door/flash", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ enabled }),
    }),
  updateDoorPin: (pin: string) =>
    requestJson<{ ok: boolean; published: boolean }>("/api/door/pin", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ pin }),
    }),
  testTelegram: () => requestJson<{ ok: boolean; message: string }>("/api/telegram/test", { method: "POST" }),
  listFaces: () => requestJson<{ faces: EnrolledFace[] }>("/api/faces"),
  enrollFace: (formData: FormData) =>
    requestJson<{ face: EnrolledFace }>("/api/faces", {
      method: "POST",
      body: formData,
    }),
  deleteFace: (id: number) => requestJson<{ ok: boolean }>(`/api/faces/${id}`, { method: "DELETE" }),
  listEvents: (status?: EventStatus) => {
    const q = status ? `?status=${encodeURIComponent(status)}&limit=50` : "?limit=50";
    return requestJson<{ events: DetectionEvent[] }>(`/api/events${q}`);
  },
};
