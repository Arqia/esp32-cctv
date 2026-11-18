export interface DetectionItem {
  label: string;
  status: "Known" | "Intruder";
  score: number;
  box: [number, number, number, number];
}

export interface SystemStatus {
  camOnline: boolean;
  esp32dOnline: boolean;
  mqttConnected: boolean;
  fps: number;
  inferMs: number;
  mode: "AUTO" | "MANUAL";
  pan: number;
  tilt: number;
  flash: boolean;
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
  status: "Known" | "Intruder";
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
  sendControl: (payload: { mode?: "AUTO" | "MANUAL"; pan?: number; tilt?: number; flash?: boolean }) =>
    requestJson<{ ok: boolean }>("/api/control", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(payload),
    }),
  listFaces: () => requestJson<{ faces: EnrolledFace[] }>("/api/faces"),
  enrollFace: (formData: FormData) =>
    requestJson<{ face: EnrolledFace }>("/api/faces", {
      method: "POST",
      body: formData,
    }),
  deleteFace: (id: number) => requestJson<{ ok: boolean }>(`/api/faces/${id}`, { method: "DELETE" }),
  listEvents: (status?: "Known" | "Intruder") => {
    const q = status ? `?status=${encodeURIComponent(status)}&limit=50` : "?limit=50";
    return requestJson<{ events: DetectionEvent[] }>(`/api/events${q}`);
  },
};
