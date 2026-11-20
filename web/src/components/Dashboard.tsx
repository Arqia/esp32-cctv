import {
  Alert,
  AlertDialog,
  Button,
  Card,
  Chip,
  Description,
  FieldError,
  Form,
  Input,
  Label,
  Modal,
  ProgressBar,
  Separator,
  Spinner,
  Switch,
  Table,
  Tabs,
  TextField,
} from "@heroui/react";
import {
  Bell,
  Camera,
  Flashlight,
  KeyRound,
  Lock,
  LockOpen,
  LogOut,
  RefreshCw,
  Send,
  ShieldAlert,
  Trash2,
  VideoOff,
} from "lucide-react";
import { useCallback, useEffect, useState } from "react";
import { api, type DetectionEvent, type EnrolledFace, type EventStatus, type SystemStatus } from "../api";
import { EnrollModal } from "./EnrollModal";
import { ThemeToggle } from "./ThemeToggle";

interface DashboardProps {
  onLogout: () => void;
}

const dateFormatter = new Intl.DateTimeFormat("id-ID", {
  dateStyle: "short",
  timeStyle: "medium",
});

function formatTimestamp(iso: string): string {
  const dt = new Date(iso);
  return Number.isNaN(dt.getTime()) ? iso : dateFormatter.format(dt);
}

const INITIAL_STATUS: SystemStatus = {
  camOnline: false,
  esp32dOnline: false,
  mqttConnected: false,
  telegramConfigured: false,
  fps: 0,
  inferMs: 0,
  locked: true,
  unlockRemainingSec: 0,
  alarm: false,
  lockoutSec: 0,
  expression: "IDLE",
  flash: false,
  offlinePinReady: false,
  faceState: "idle",
  faceVerifyLabel: "",
  faceProgressPct: 0,
  tunnelUrl: "",
  detections: [],
};

const EVENT_FILTERS: ReadonlyArray<{ id: "ALL" | EventStatus; label: string }> = [
  { id: "ALL", label: "Semua" },
  { id: "Known", label: "Known" },
  { id: "Intruder", label: "Intruder" },
  { id: "Bell", label: "Bell" },
  { id: "PinOk", label: "PIN OK" },
  { id: "PinLockout", label: "PIN Lockout" },
  { id: "RemoteUnlock", label: "Remote" },
  { id: "DeviceStatus", label: "Perangkat" },
];

function statusChipColor(status: EventStatus): "success" | "danger" | "warning" | "accent" | "default" {
  if (status === "Known" || status === "PinOk" || status === "RemoteUnlock") return "success";
  if (status === "Intruder" || status === "PinLockout") return "danger";
  if (status === "Bell") return "warning";
  return "default";
}

export function Dashboard({ onLogout }: DashboardProps) {
  const [status, setStatus] = useState<SystemStatus>(INITIAL_STATUS);
  const [events, setEvents] = useState<DetectionEvent[]>([]);
  const [faces, setFaces] = useState<EnrolledFace[]>([]);
  const [eventFilter, setEventFilter] = useState<"ALL" | EventStatus>("ALL");
  const [previewEvent, setPreviewEvent] = useState<DetectionEvent | null>(null);
  const [faceToDelete, setFaceToDelete] = useState<EnrolledFace | null>(null);
  const [deletingFace, setDeletingFace] = useState(false);
  const [controlError, setControlError] = useState("");
  const [controlNotice, setControlNotice] = useState("");
  const [actionBusy, setActionBusy] = useState<"" | "unlock" | "lock" | "alarm">("");
  const [doorPinInput, setDoorPinInput] = useState("");
  const [doorPinError, setDoorPinError] = useState("");
  const [pinBusy, setPinBusy] = useState(false);
  const [tgBusy, setTgBusy] = useState(false);
  const [streamKey, setStreamKey] = useState(() => Date.now());

  const refreshData = useCallback(async () => {
    try {
      const [st, ev, fc] = await Promise.all([
        api.getStatus(),
        api.listEvents(eventFilter === "ALL" ? undefined : eventFilter),
        api.listFaces(),
      ]);
      setStatus(st);
      setEvents(ev.events);
      setFaces(fc.faces);
    } catch {
      // Sesi kadaluarsa ditangani saat interaksi berikutnya
    }
  }, [eventFilter]);

  useEffect(() => {
    refreshData();
  }, [refreshData]);

  useEffect(() => {
    let ws: WebSocket | null = null;
    let closed = false;
    let timer: number | undefined;

    const connect = () => {
      const proto = window.location.protocol === "https:" ? "wss:" : "ws:";
      ws = new WebSocket(`${proto}//${window.location.host}/ws/ui`);
      ws.onmessage = (ev) => {
        try {
          const next = JSON.parse(ev.data) as SystemStatus;
          setStatus(next);
        } catch {
          // Abaikan payload non-JSON
        }
      };
      ws.onclose = () => {
        if (!closed) {
          timer = window.setTimeout(connect, 2500);
        }
      };
    };

    connect();
    return () => {
      closed = true;
      if (timer) window.clearTimeout(timer);
      ws?.close();
    };
  }, []);

  useEffect(() => {
    const pollId = window.setInterval(() => {
      api
        .listEvents(eventFilter === "ALL" ? undefined : eventFilter)
        .then((res) => setEvents(res.events))
        .catch(() => {});
    }, 5000);
    return () => window.clearInterval(pollId);
  }, [eventFilter]);

  const runAction = async (
    fn: () => Promise<unknown>,
    successMsg?: string,
    busyKey: "" | "unlock" | "lock" | "alarm" = ""
  ) => {
    setControlError("");
    setControlNotice("");
    if (busyKey) setActionBusy(busyKey);
    try {
      await fn();
      if (successMsg) setControlNotice(successMsg);
      const st = await api.getStatus();
      setStatus(st);
    } catch (err) {
      setControlError(err instanceof Error ? err.message : "Gagal mengirim perintah");
    } finally {
      if (busyKey) setActionBusy("");
    }
  };

  const handleSaveDoorPin = async (e: React.FormEvent<HTMLFormElement>) => {
    e.preventDefault();
    const clean = doorPinInput.trim();
    if (!/^\d{6}$/.test(clean)) {
      setDoorPinError("PIN pintu harus tepat 6 digit angka.");
      setControlNotice("");
      return;
    }
    setDoorPinError("");
    setPinBusy(true);
    await runAction(async () => {
      await api.updateDoorPin(clean);
      setDoorPinInput("");
    }, "PIN pintu diperbarui dan dikirim ke NVS ESP32-D.");
    setPinBusy(false);
  };

  const handleTestTelegram = async () => {
    setTgBusy(true);
    setControlError("");
    setControlNotice("");
    try {
      const res = await api.testTelegram();
      setControlNotice(res.message);
    } catch (err) {
      setControlError(err instanceof Error ? err.message : "Tes Telegram gagal");
    } finally {
      setTgBusy(false);
    }
  };

  const handleConfirmDeleteFace = async () => {
    if (!faceToDelete) return;
    setDeletingFace(true);
    try {
      await api.deleteFace(faceToDelete.id);
      const res = await api.listFaces();
      setFaces(res.faces);
      setFaceToDelete(null);
    } catch (err) {
      setControlError(err instanceof Error ? err.message : "Gagal menghapus wajah");
    } finally {
      setDeletingFace(false);
    }
  };

  const handleLogout = async () => {
    await api.logout().catch(() => {});
    onLogout();
  };

  const primaryDetection = status.detections[0];

  return (
    <div className="min-h-screen bg-background text-foreground">
      <a
        href="#main-content"
        className="visually-hidden fixed left-3 top-3 z-50 rounded-lg bg-accent px-3 py-2 text-sm font-medium text-accent-foreground shadow-overlay"
      >
        Lewati ke konten utama
      </a>

      <header className="sticky top-0 z-20 border-b border-separator bg-surface/90 backdrop-blur-md">
        <div className="mx-auto flex max-w-6xl flex-wrap items-center justify-between gap-3 px-4 py-3">
          <div className="flex items-center gap-3">
            <div className="flex size-9 shrink-0 items-center justify-center rounded-xl bg-accent-soft text-accent-soft-foreground">
              <Camera aria-hidden="true" className="size-4" />
            </div>
            <div>
              <h1 className="text-base font-semibold leading-tight tracking-tight">
                IoT Smart Door &amp; CCTV
              </h1>
              <p className="text-xs text-muted">ESP32-CAM VGA · ESP32-D · fvault CPU CV</p>
            </div>
          </div>

          <div className="flex flex-wrap items-center gap-2">
            <Chip color={status.camOnline ? "success" : "danger"} size="sm" variant="soft">
              <Chip.Label>CAM {status.camOnline ? "Online" : "Offline"}</Chip.Label>
            </Chip>
            <Chip color={status.esp32dOnline ? "success" : "warning"} size="sm" variant="soft">
              <Chip.Label>ESP32-D {status.esp32dOnline ? "Online" : "Standby"}</Chip.Label>
            </Chip>
            <Chip color={status.mqttConnected ? "success" : "default"} size="sm" variant="soft">
              <Chip.Label>MQTT {status.mqttConnected ? "Aktif" : "Offline"}</Chip.Label>
            </Chip>
            <Chip size="sm" variant="secondary">
              <Chip.Label className="tabular-nums">
                {status.fps.toFixed(1)} FPS · {status.inferMs.toFixed(0)} ms
              </Chip.Label>
            </Chip>
            <ThemeToggle />
            <Button aria-label="Keluar dari dashboard" size="sm" variant="tertiary" onPress={handleLogout}>
              <LogOut aria-hidden="true" className="size-4" />
              Keluar
            </Button>
          </div>
        </div>
      </header>

      <main
        id="main-content"
        tabIndex={-1}
        className="mx-auto flex max-w-6xl flex-col gap-6 px-4 py-6 outline-none"
      >
        <section className="grid grid-cols-1 gap-6 lg:grid-cols-3">
          <Card className="lg:col-span-2">
            <Card.Header className="flex flex-row flex-wrap items-center justify-between gap-2">
              <div>
                <Card.Title>Live Stream &amp; Verifikasi Wajah</Card.Title>
                <Card.Description>VGA 640×480 · WireGuard UDP · YuNet + SFace CPU</Card.Description>
              </div>
              <Button size="sm" variant="secondary" onPress={() => setStreamKey(Date.now())}>
                <RefreshCw aria-hidden="true" className="size-3.5" />
                Refresh Stream
              </Button>
            </Card.Header>

            <Card.Content className="flex flex-col gap-4">
              <div className="relative flex aspect-4/3 w-full items-center justify-center overflow-hidden rounded-xl border border-border bg-surface-secondary">
                {status.camOnline ? (
                  <img
                    key={streamKey}
                    alt="Stream langsung kamera CCTV dengan kotak deteksi wajah"
                    className="h-full w-full object-contain"
                    src={`/api/stream?k=${streamKey}`}
                  />
                ) : (
                  <div className="flex flex-col items-center gap-2 p-6 text-center text-muted">
                    <VideoOff aria-hidden="true" className="size-8" />
                    <p className="text-sm font-medium text-foreground">Menunggu Stream ESP32-CAM</p>
                    <p className="max-w-xs text-xs">
                      Kamera akan tampil otomatis setelah ESP32-CAM mengirim stream UDP.
                    </p>
                  </div>
                )}
              </div>

              {status.faceState === "verifying" && status.faceProgressPct > 0 ? (
                <div className="rounded-xl bg-surface-secondary p-3.5">
                  <ProgressBar
                    aria-label={`Verifikasi wajah ${status.faceVerifyLabel}`}
                    color="accent"
                    size="sm"
                    value={Math.min(100, Math.max(0, status.faceProgressPct))}
                  >
                    <Label>Memverifikasi wajah: {status.faceVerifyLabel} (tahan 3 dtk)</Label>
                    <ProgressBar.Output className="tabular-nums" />
                    <ProgressBar.Track>
                      <ProgressBar.Fill />
                    </ProgressBar.Track>
                  </ProgressBar>
                </div>
              ) : null}

              {primaryDetection ? (
                <Alert status={primaryDetection.status === "Known" ? "success" : "danger"}>
                  <Alert.Indicator />
                  <Alert.Content>
                    <Alert.Title>
                      {primaryDetection.status === "Known"
                        ? `Penghuni Terdaftar: ${primaryDetection.label}`
                        : "Peringatan: Orang Asing (Intruder)"}
                    </Alert.Title>
                    <Alert.Description className="tabular-nums">
                      Skor kemiripan cosine: {primaryDetection.score.toFixed(3)} · Total terdeteksi:{" "}
                      {status.detections.length} wajah.
                    </Alert.Description>
                  </Alert.Content>
                </Alert>
              ) : (
                <Alert>
                  <Alert.Indicator />
                  <Alert.Content>
                    <Alert.Title>Status Verifikasi: Siaga</Alert.Title>
                    <Alert.Description>Belum ada wajah yang terdeteksi pada frame aktif.</Alert.Description>
                  </Alert.Content>
                </Alert>
              )}
            </Card.Content>
          </Card>

          <Card>
            <Card.Header>
              <Card.Title>Kendali Smart Door</Card.Title>
              <Card.Description>Status indikator solenoid (2 LED), Buzzer, PIN, &amp; Telegram.</Card.Description>
            </Card.Header>

            <Card.Content className="flex flex-col gap-4">
              <div className="flex flex-col gap-2.5 rounded-xl bg-surface-secondary p-3.5">
                <div className="flex items-center justify-between gap-2">
                  <div className="flex items-center gap-2">
                    {status.locked ? (
                      <Lock aria-hidden="true" className="size-4 shrink-0 text-danger" />
                    ) : (
                      <LockOpen aria-hidden="true" className="size-4 shrink-0 text-success" />
                    )}
                    <span className="text-sm font-semibold tabular-nums">
                      {status.locked
                        ? "PINTU TERKUNCI"
                        : `PINTU TERBUKA${status.unlockRemainingSec > 0 ? ` (${status.unlockRemainingSec} dtk)` : ""}`}
                    </span>
                  </div>
                  <Chip color={status.locked ? "danger" : "success"} size="sm" variant="soft">
                    <Chip.Label>{status.locked ? "LED Merah" : "LED Hijau"}</Chip.Label>
                  </Chip>
                </div>

                <div className="flex flex-wrap items-center gap-1.5 text-xs">
                  <Chip size="sm" variant="secondary">
                    <Chip.Label>Ekspresi: {status.expression}</Chip.Label>
                  </Chip>
                  {status.offlinePinReady ? (
                    <Chip color="success" size="sm" variant="soft">
                      <Chip.Label>NVS PIN Siap</Chip.Label>
                    </Chip>
                  ) : null}
                  {status.alarm ? (
                    <Chip color="danger" size="sm" variant="soft">
                      <Chip.Label>Alarm Aktif</Chip.Label>
                    </Chip>
                  ) : null}
                </div>

                {status.lockoutSec > 0 ? (
                  <p className="text-xs font-medium text-danger tabular-nums">
                    Keypad dikunci sementara: {status.lockoutSec} detik tersisa.
                  </p>
                ) : null}
              </div>

              <div className="grid grid-cols-2 gap-2">
                <Button
                  fullWidth
                  isPending={actionBusy === "unlock"}
                  variant="primary"
                  onPress={() =>
                    runAction(api.unlockDoor, "Perintah buka pintu (5 detik) dikirim.", "unlock")
                  }
                >
                  {({ isPending }) => (
                    <>
                      {isPending ? <Spinner color="current" size="sm" /> : <LockOpen aria-hidden="true" className="size-4" />}
                      Buka Pintu
                    </>
                  )}
                </Button>
                <Button
                  fullWidth
                  isPending={actionBusy === "lock"}
                  variant="secondary"
                  onPress={() => runAction(api.lockDoor, "Perintah kunci paksa dikirim.", "lock")}
                >
                  {({ isPending }) => (
                    <>
                      {isPending ? <Spinner color="current" size="sm" /> : <Lock aria-hidden="true" className="size-4" />}
                      Kunci Paksa
                    </>
                  )}
                </Button>
              </div>

              <Button
                fullWidth
                isPending={actionBusy === "alarm"}
                variant={status.alarm ? "danger" : "danger-soft"}
                onPress={() =>
                  runAction(
                    () => api.setAlarm(!status.alarm),
                    status.alarm ? "Alarm dimatikan." : "Alarm buzzer dinyalakan (auto-stop 30 dtk).",
                    "alarm"
                  )
                }
              >
                {({ isPending }) => (
                  <>
                    {isPending ? <Spinner color="current" size="sm" /> : <ShieldAlert aria-hidden="true" className="size-4" />}
                    {status.alarm ? "Matikan Alarm Buzzer" : "Bunyikan Alarm Buzzer"}
                  </>
                )}
              </Button>

              <div className="flex items-center justify-between rounded-xl bg-surface-secondary p-3.5">
                <Switch
                  isSelected={status.flash}
                  onChange={(on) => runAction(() => api.setFlash(on))}
                >
                  <Switch.Content>
                    <Switch.Control>
                      <Switch.Thumb />
                    </Switch.Control>
                    <div className="flex items-center gap-2.5">
                      <Flashlight aria-hidden="true" className="size-4 text-muted" />
                      <div className="flex flex-col">
                        <Label>Flash LED (GPIO 4)</Label>
                        <Description>{status.flash ? "Menyala" : "Mati"}</Description>
                      </div>
                    </div>
                  </Switch.Content>
                </Switch>
              </div>

              <Separator />

              <Form className="flex flex-col gap-2" onSubmit={handleSaveDoorPin}>
                <TextField
                  fullWidth
                  isInvalid={Boolean(doorPinError)}
                  name="doorPin"
                  value={doorPinInput}
                  onChange={(val) => {
                    setDoorPinInput(val.replace(/\D/g, "").slice(0, 6));
                    if (doorPinError) setDoorPinError("");
                  }}
                >
                  <Label className="flex items-center gap-1.5 text-xs font-medium">
                    <KeyRound aria-hidden="true" className="size-3.5 text-muted" />
                    Ubah PIN Pintu Keypad (6 digit)
                  </Label>
                  <div className="flex items-center gap-2">
                    <Input
                      autoComplete="new-password"
                      className="flex-1"
                      inputMode="numeric"
                      maxLength={6}
                      placeholder="6 digit angka"
                      type="password"
                      variant="secondary"
                    />
                    <Button isPending={pinBusy} size="sm" type="submit" variant="secondary">
                      {({ isPending }) => (
                        <>
                          {isPending ? <Spinner color="current" size="sm" /> : null}
                          Simpan
                        </>
                      )}
                    </Button>
                  </div>
                  {doorPinError ? (
                    <FieldError>{doorPinError}</FieldError>
                  ) : (
                    <Description>Hash SHA-256 disinkronkan ke NVS ESP32-D.</Description>
                  )}
                </TextField>
              </Form>

              <div className="flex items-center justify-between gap-2 rounded-xl bg-surface-secondary p-3.5">
                <div className="flex items-center gap-2.5">
                  <Bell aria-hidden="true" className="size-4 shrink-0 text-muted" />
                  <div className="flex flex-col">
                    <span className="text-xs font-medium">Notifikasi Telegram</span>
                    <span className="text-xs text-muted">
                      {status.telegramConfigured ? "Bot Aktif (Long-Polling)" : "Belum Dikonfigurasi"}
                    </span>
                  </div>
                </div>
                <Button isPending={tgBusy} size="sm" variant="tertiary" onPress={handleTestTelegram}>
                  {({ isPending }) => (
                    <>
                      {isPending ? <Spinner color="current" size="sm" /> : <Send aria-hidden="true" className="size-3.5" />}
                      Tes
                    </>
                  )}
                </Button>
              </div>

              {controlError ? (
                <div role="alert" aria-live="assertive">
                  <Alert status="danger">
                    <Alert.Indicator />
                    <Alert.Content>
                      <Alert.Description>{controlError}</Alert.Description>
                    </Alert.Content>
                  </Alert>
                </div>
              ) : null}

              {controlNotice ? (
                <div data-testid="control-notice" role="status" aria-live="polite">
                  <Alert status="success">
                    <Alert.Indicator />
                    <Alert.Content>
                      <Alert.Description>{controlNotice}</Alert.Description>
                    </Alert.Content>
                  </Alert>
                </div>
              ) : null}

              {status.tunnelUrl ? (
                <p className="truncate rounded-lg bg-surface-secondary px-3 py-2 text-xs text-muted">
                  Endpoint: <span className="font-mono text-foreground">{status.tunnelUrl}</span>
                </p>
              ) : null}
            </Card.Content>
          </Card>
        </section>

        <section>
          <Tabs className="w-full">
            <Tabs.ListContainer>
              <Tabs.List aria-label="Menu data Smart Door">
                <Tabs.Tab id="logs">
                  Log Akses ({events.length})
                  <Tabs.Indicator />
                </Tabs.Tab>
                <Tabs.Tab id="faces">
                  Penghuni ({faces.length})
                  <Tabs.Indicator />
                </Tabs.Tab>
              </Tabs.List>
            </Tabs.ListContainer>

            <Tabs.Panel className="pt-4" id="logs">
              <Card>
                <Card.Header className="flex flex-row flex-wrap items-center justify-between gap-3">
                  <div>
                    <Card.Title>Riwayat Akses &amp; Deteksi</Card.Title>
                    <Card.Description>
                      Mencatat deteksi wajah, bel pintu, PIN, remote unlock, dan status perangkat.
                    </Card.Description>
                  </div>
                  <div className="flex flex-wrap gap-1.5" role="group" aria-label="Filter jenis event">
                    {EVENT_FILTERS.map((f) => (
                      <Button
                        key={f.id}
                        aria-pressed={eventFilter === f.id}
                        size="sm"
                        variant={eventFilter === f.id ? "primary" : "secondary"}
                        onPress={() => setEventFilter(f.id)}
                      >
                        {f.label}
                      </Button>
                    ))}
                  </div>
                </Card.Header>
                <Card.Content>
                  <Table>
                    <Table.ScrollContainer>
                      <Table.Content aria-label="Tabel riwayat akses dan deteksi" className="min-w-[560px]">
                        <Table.Header>
                          <Table.Column isRowHeader>Waktu</Table.Column>
                          <Table.Column>Event</Table.Column>
                          <Table.Column>Keterangan</Table.Column>
                          <Table.Column>Skor</Table.Column>
                          <Table.Column>Snapshot</Table.Column>
                        </Table.Header>
                        <Table.Body>
                          {events.length === 0 ? (
                            <Table.Row>
                              <Table.Cell className="text-muted">Belum ada log</Table.Cell>
                              <Table.Cell>-</Table.Cell>
                              <Table.Cell>-</Table.Cell>
                              <Table.Cell>-</Table.Cell>
                              <Table.Cell>-</Table.Cell>
                            </Table.Row>
                          ) : (
                            events.map((ev) => (
                              <Table.Row key={ev.id}>
                                <Table.Cell className="tabular-nums">{formatTimestamp(ev.createdAt)}</Table.Cell>
                                <Table.Cell>
                                  <Chip color={statusChipColor(ev.status)} size="sm" variant="soft">
                                    <Chip.Label>{ev.status}</Chip.Label>
                                  </Chip>
                                </Table.Cell>
                                <Table.Cell className="font-medium">{ev.label}</Table.Cell>
                                <Table.Cell className="tabular-nums">{ev.score.toFixed(3)}</Table.Cell>
                                <Table.Cell>
                                  {ev.snapshotUrl ? (
                                    <Button
                                      size="sm"
                                      variant="tertiary"
                                      onPress={() => setPreviewEvent(ev)}
                                    >
                                      Lihat Foto
                                    </Button>
                                  ) : (
                                    <span className="text-xs text-muted">-</span>
                                  )}
                                </Table.Cell>
                              </Table.Row>
                            ))
                          )}
                        </Table.Body>
                      </Table.Content>
                    </Table.ScrollContainer>
                  </Table>
                </Card.Content>
              </Card>
            </Tabs.Panel>

            <Tabs.Panel className="pt-4" id="faces">
              <Card>
                <Card.Header className="flex flex-row flex-wrap items-center justify-between gap-3">
                  <div>
                    <Card.Title>Penghuni Terdaftar</Card.Title>
                    <Card.Description>Database embedding wajah untuk auto-unlock 3 detik (Known).</Card.Description>
                  </div>
                  <EnrollModal camOnline={status.camOnline} onEnrolled={refreshData} />
                </Card.Header>
                <Card.Content>
                  {faces.length === 0 ? (
                    <p className="py-8 text-center text-sm text-muted">
                      Belum ada wajah terdaftar. Klik &ldquo;Daftarkan Wajah&rdquo; untuk memulai.
                    </p>
                  ) : (
                    <div className="grid grid-cols-1 gap-4 sm:grid-cols-2 md:grid-cols-3 lg:grid-cols-4">
                      {faces.map((face) => (
                        <div
                          key={face.id}
                          className="flex items-center gap-3 rounded-xl bg-surface-secondary p-3"
                        >
                          <img
                            alt={face.name}
                            className="size-14 shrink-0 rounded-lg border border-border object-cover"
                            src={face.photoUrl}
                          />
                          <div className="min-w-0 flex-1">
                            <p className="truncate font-semibold text-foreground">{face.name}</p>
                            <p className="text-xs text-muted tabular-nums">{formatTimestamp(face.createdAt)}</p>
                          </div>
                          <Button
                            aria-label={`Hapus wajah ${face.name}`}
                            isIconOnly
                            size="sm"
                            variant="danger-soft"
                            onPress={() => setFaceToDelete(face)}
                          >
                            <Trash2 aria-hidden="true" className="size-4" />
                          </Button>
                        </div>
                      ))}
                    </div>
                  )}
                </Card.Content>
              </Card>
            </Tabs.Panel>
          </Tabs>
        </section>
      </main>

      <Modal.Backdrop isOpen={previewEvent !== null} onOpenChange={(open) => !open && setPreviewEvent(null)}>
        <Modal.Container>
          <Modal.Dialog className="sm:max-w-lg">
            <Modal.CloseTrigger />
            <Modal.Header>
              <Modal.Heading>
                {previewEvent ? `${previewEvent.status}: ${previewEvent.label}` : "Snapshot"}
              </Modal.Heading>
              <p className="text-xs text-muted tabular-nums">
                {previewEvent ? `${formatTimestamp(previewEvent.createdAt)} · Skor ${previewEvent.score.toFixed(3)}` : ""}
              </p>
            </Modal.Header>
            <Modal.Body>
              {previewEvent && previewEvent.snapshotUrl ? (
                <img
                  alt={`Tangkapan kamera saat event ${previewEvent.label}`}
                  className="w-full rounded-xl border border-border object-contain"
                  src={previewEvent.snapshotUrl}
                />
              ) : null}
            </Modal.Body>
            <Modal.Footer>
              <Button slot="close" variant="secondary">
                Tutup
              </Button>
            </Modal.Footer>
          </Modal.Dialog>
        </Modal.Container>
      </Modal.Backdrop>

      <AlertDialog.Backdrop
        isOpen={faceToDelete !== null}
        onOpenChange={(open) => !open && !deletingFace && setFaceToDelete(null)}
      >
        <AlertDialog.Container>
          <AlertDialog.Dialog className="sm:max-w-md">
            <AlertDialog.CloseTrigger />
            <AlertDialog.Header>
              <AlertDialog.Icon status="danger" />
              <AlertDialog.Heading>Hapus Wajah Penghuni?</AlertDialog.Heading>
            </AlertDialog.Header>
            <AlertDialog.Body>
              <p className="text-sm text-muted">
                Data wajah <strong className="text-foreground">{faceToDelete?.name}</strong> akan
                dihapus permanen dari database pengenalan wajah.
              </p>
            </AlertDialog.Body>
            <AlertDialog.Footer>
              <Button isDisabled={deletingFace} slot="close" variant="tertiary">
                Batal
              </Button>
              <Button isPending={deletingFace} variant="danger" onPress={handleConfirmDeleteFace}>
                {({ isPending }) => (
                  <>
                    {isPending ? <Spinner color="current" size="sm" /> : null}
                    {isPending ? "Menghapus..." : "Hapus Permanen"}
                  </>
                )}
              </Button>
            </AlertDialog.Footer>
          </AlertDialog.Dialog>
        </AlertDialog.Container>
      </AlertDialog.Backdrop>
    </div>
  );
}
