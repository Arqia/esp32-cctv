import {
  Alert,
  Button,
  Card,
  Chip,
  Description,
  Label,
  Modal,
  Separator,
  Switch,
  Table,
  Tabs,
} from "@heroui/react";
import {
  ArrowDown,
  ArrowLeft,
  ArrowRight,
  ArrowUp,
  Camera,
  Crosshair,
  Flashlight,
  LogOut,
  Trash2,
  VideoOff,
} from "lucide-react";
import { useCallback, useEffect, useState } from "react";
import { api, type DetectionEvent, type EnrolledFace, type SystemStatus } from "../api";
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
  fps: 0,
  inferMs: 0,
  mode: "AUTO",
  pan: 90,
  tilt: 90,
  flash: false,
  tunnelUrl: "",
  detections: [],
};

export function Dashboard({ onLogout }: DashboardProps) {
  const [status, setStatus] = useState<SystemStatus>(INITIAL_STATUS);
  const [events, setEvents] = useState<DetectionEvent[]>([]);
  const [faces, setFaces] = useState<EnrolledFace[]>([]);
  const [eventFilter, setEventFilter] = useState<"ALL" | "Known" | "Intruder">("ALL");
  const [previewEvent, setPreviewEvent] = useState<DetectionEvent | null>(null);
  const [controlError, setControlError] = useState("");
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
      api.listEvents(eventFilter === "ALL" ? undefined : eventFilter).then((res) => setEvents(res.events)).catch(() => {});
    }, 5000);
    return () => window.clearInterval(pollId);
  }, [eventFilter]);

  const sendControl = async (payload: Parameters<typeof api.sendControl>[0]) => {
    setControlError("");
    try {
      await api.sendControl(payload);
    } catch (err) {
      setControlError(err instanceof Error ? err.message : "Gagal mengirim perintah");
    }
  };

  const stepPanTilt = (dPan: number, dTilt: number) => {
    const nextPan = Math.max(20, Math.min(160, status.pan + dPan));
    const nextTilt = Math.max(35, Math.min(135, status.tilt + dTilt));
    sendControl({ mode: "MANUAL", pan: nextPan, tilt: nextTilt });
  };

  const handleDeleteFace = async (id: number) => {
    await api.deleteFace(id);
    const res = await api.listFaces();
    setFaces(res.faces);
  };

  const handleLogout = async () => {
    await api.logout().catch(() => {});
    onLogout();
  };

  const primaryDetection = status.detections[0];

  return (
    <div className="min-h-screen bg-background text-foreground">
      <header className="border-b border-border bg-surface">
        <div className="mx-auto flex max-w-6xl flex-wrap items-center justify-between gap-3 px-4 py-3">
          <div className="flex items-center gap-3">
            <div className="flex size-9 items-center justify-center rounded-lg border border-border bg-surface-secondary">
              <Camera aria-hidden="true" className="size-4" />
            </div>
            <div>
              <h1 className="text-base font-semibold leading-tight">IoT Smart CCTV</h1>
              <p className="text-xs text-muted">ESP32-CAM + ESP32-D + fvault CPU CV</p>
            </div>
          </div>

          <div className="flex flex-wrap items-center gap-2">
            <Chip color={status.camOnline ? "success" : "danger"} size="sm" variant="soft">
              <Chip.Label>CAM {status.camOnline ? "Online" : "Offline"}</Chip.Label>
            </Chip>
            <Chip color={status.esp32dOnline ? "success" : "warning"} size="sm" variant="soft">
              <Chip.Label>ESP32-D {status.esp32dOnline ? "Online" : "Standby"}</Chip.Label>
            </Chip>
            <Chip size="sm" variant="secondary">
              <Chip.Label>{status.fps.toFixed(1)} FPS · {status.inferMs.toFixed(0)} ms</Chip.Label>
            </Chip>
            <ThemeToggle />
            <Button aria-label="Keluar dari dashboard" size="sm" variant="tertiary" onPress={handleLogout}>
              <LogOut aria-hidden="true" className="size-4" />
              Keluar
            </Button>
          </div>
        </div>
      </header>

      <main className="mx-auto flex max-w-6xl flex-col gap-6 px-4 py-6">
        <section aria-label="Monitor Kamera dan Kendali" className="grid grid-cols-1 gap-6 lg:grid-cols-3">
          <Card className="border border-border bg-surface lg:col-span-2">
            <Card.Header className="flex flex-row items-center justify-between gap-2">
              <div>
                <Card.Title>Live Stream &amp; Verifikasi Wajah</Card.Title>
                <Card.Description>QVGA 320×240 · YuNet + SFace CPU Inference</Card.Description>
              </div>
              <Button
                size="sm"
                variant="secondary"
                onPress={() => setStreamKey(Date.now())}
              >
                Refresh Stream
              </Button>
            </Card.Header>

            <Card.Content className="flex flex-col gap-4">
              <div className="relative flex aspect-4/3 w-full items-center justify-center overflow-hidden rounded-lg border border-border bg-surface-secondary">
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
                      Kamera akan tampil otomatis setelah ESP32-CAM terhubung ke WebSocket tunnel.
                    </p>
                  </div>
                )}
              </div>

              {primaryDetection ? (
                <Alert status={primaryDetection.status === "Known" ? "success" : "danger"}>
                  <Alert.Indicator />
                  <Alert.Content>
                    <Alert.Title>
                      {primaryDetection.status === "Known"
                        ? `Penghuni Terdaftar: ${primaryDetection.label}`
                        : "Peringatan: Orang Asing (Intruder)"}
                    </Alert.Title>
                    <Alert.Description>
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

          <Card className="border border-border bg-surface">
            <Card.Header>
              <Card.Title>Kendali Aktuator ESP32-D</Card.Title>
              <Card.Description>State machine AUTO tracking vs MANUAL override.</Card.Description>
            </Card.Header>

            <Card.Content className="flex flex-col gap-5">
              <div className="flex items-center justify-between rounded-lg border border-border bg-surface-secondary p-3">
                <Switch
                  isSelected={status.mode === "MANUAL"}
                  onChange={(manual) => sendControl({ mode: manual ? "MANUAL" : "AUTO" })}
                >
                  <Switch.Content>
                    <Switch.Control>
                      <Switch.Thumb />
                    </Switch.Control>
                    <div className="flex flex-col">
                      <Label>Mode Manual Override</Label>
                      <Description>
                        {status.mode === "MANUAL"
                          ? "Dikendalikan dari dashboard (timeout 30 dtk)"
                          : "Otomatis melacak gerakan Stage 1"}
                      </Description>
                    </div>
                  </Switch.Content>
                </Switch>
              </div>

              <div className="flex flex-col items-center gap-2">
                <div className="flex w-full items-center justify-between text-xs text-muted">
                  <span>Pan: {status.pan}° (20°–160°)</span>
                  <span>Tilt: {status.tilt}° (35°–135°)</span>
                </div>

                <div className="grid grid-cols-3 gap-2 pt-1">
                  <div />
                  <Button
                    aria-label="Arahkan kamera ke atas"
                    isIconOnly
                    variant="secondary"
                    onPress={() => stepPanTilt(0, -10)}
                  >
                    <ArrowUp aria-hidden="true" className="size-4" />
                  </Button>
                  <div />

                  <Button
                    aria-label="Arahkan kamera ke kiri"
                    isIconOnly
                    variant="secondary"
                    onPress={() => stepPanTilt(-15, 0)}
                  >
                    <ArrowLeft aria-hidden="true" className="size-4" />
                  </Button>
                  <Button
                    aria-label="Pusatkan kamera ke tengah 90 derajat"
                    isIconOnly
                    variant="primary"
                    onPress={() => sendControl({ mode: "MANUAL", pan: 90, tilt: 90 })}
                  >
                    <Crosshair aria-hidden="true" className="size-4" />
                  </Button>
                  <Button
                    aria-label="Arahkan kamera ke kanan"
                    isIconOnly
                    variant="secondary"
                    onPress={() => stepPanTilt(15, 0)}
                  >
                    <ArrowRight aria-hidden="true" className="size-4" />
                  </Button>

                  <div />
                  <Button
                    aria-label="Arahkan kamera ke bawah"
                    isIconOnly
                    variant="secondary"
                    onPress={() => stepPanTilt(0, 10)}
                  >
                    <ArrowDown aria-hidden="true" className="size-4" />
                  </Button>
                  <div />
                </div>
              </div>

              <Separator />

              <div className="flex items-center justify-between rounded-lg border border-border bg-surface-secondary p-3">
                <Switch
                  isSelected={status.flash}
                  onChange={(on) => sendControl({ flash: on })}
                >
                  <Switch.Content>
                    <Switch.Control>
                      <Switch.Thumb />
                    </Switch.Control>
                    <div className="flex items-center gap-2">
                      <Flashlight aria-hidden="true" className="size-4 text-muted" />
                      <div className="flex flex-col">
                        <Label>Flash LED (GPIO 4)</Label>
                        <Description>{status.flash ? "Menyala" : "Mati"}</Description>
                      </div>
                    </div>
                  </Switch.Content>
                </Switch>
              </div>

              {controlError ? (
                <Alert status="danger">
                  <Alert.Indicator />
                  <Alert.Content>
                    <Alert.Description>{controlError}</Alert.Description>
                  </Alert.Content>
                </Alert>
              ) : null}

              {status.tunnelUrl ? (
                <p className="truncate rounded-md border border-border bg-surface-secondary px-2.5 py-1.5 text-xs text-muted">
                  Tunnel: {status.tunnelUrl}
                </p>
              ) : null}
            </Card.Content>
          </Card>
        </section>

        <section aria-label="Riwayat Deteksi dan Daftar Wajah">
          <Tabs className="w-full">
            <Tabs.ListContainer>
              <Tabs.List aria-label="Menu data CCTV">
                <Tabs.Tab id="logs">
                  Log Deteksi ({events.length})
                  <Tabs.Indicator />
                </Tabs.Tab>
                <Tabs.Tab id="faces">
                  Penghuni Terdaftar ({faces.length})
                  <Tabs.Indicator />
                </Tabs.Tab>
              </Tabs.List>
            </Tabs.ListContainer>

            <Tabs.Panel className="pt-4" id="logs">
              <Card className="border border-border bg-surface">
                <Card.Header className="flex flex-row flex-wrap items-center justify-between gap-3">
                  <div>
                    <Card.Title>Riwayat Deteksi</Card.Title>
                    <Card.Description>Tercatat otomatis dengan cooldown penyimpanan 10 detik.</Card.Description>
                  </div>
                  <div className="flex gap-2">
                    {(["ALL", "Known", "Intruder"] as const).map((f) => (
                      <Button
                        key={f}
                        size="sm"
                        variant={eventFilter === f ? "primary" : "secondary"}
                        onPress={() => setEventFilter(f)}
                      >
                        {f === "ALL" ? "Semua" : f}
                      </Button>
                    ))}
                  </div>
                </Card.Header>
                <Card.Content>
                  <Table>
                    <Table.ScrollContainer>
                      <Table.Content aria-label="Tabel riwayat deteksi wajah" className="min-w-[560px]">
                        <Table.Header>
                          <Table.Column isRowHeader>Waktu</Table.Column>
                          <Table.Column>Status</Table.Column>
                          <Table.Column>Identitas</Table.Column>
                          <Table.Column>Skor</Table.Column>
                          <Table.Column>Snapshot</Table.Column>
                        </Table.Header>
                        <Table.Body>
                          {events.length === 0 ? (
                            <Table.Row>
                              <Table.Cell className="text-muted">Belum ada log deteksi</Table.Cell>
                              <Table.Cell>-</Table.Cell>
                              <Table.Cell>-</Table.Cell>
                              <Table.Cell>-</Table.Cell>
                              <Table.Cell>-</Table.Cell>
                            </Table.Row>
                          ) : (
                            events.map((ev) => (
                              <Table.Row key={ev.id}>
                                <Table.Cell>{formatTimestamp(ev.createdAt)}</Table.Cell>
                                <Table.Cell>
                                  <Chip
                                    color={ev.status === "Known" ? "success" : "danger"}
                                    size="sm"
                                    variant="soft"
                                  >
                                    <Chip.Label>{ev.status}</Chip.Label>
                                  </Chip>
                                </Table.Cell>
                                <Table.Cell className="font-medium">{ev.label}</Table.Cell>
                                <Table.Cell>{ev.score.toFixed(3)}</Table.Cell>
                                <Table.Cell>
                                  <Button
                                    size="sm"
                                    variant="tertiary"
                                    onPress={() => setPreviewEvent(ev)}
                                  >
                                    Lihat Foto
                                  </Button>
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
              <Card className="border border-border bg-surface">
                <Card.Header className="flex flex-row flex-wrap items-center justify-between gap-3">
                  <div>
                    <Card.Title>Penghuni Terdaftar</Card.Title>
                    <Card.Description>Database embedding wajah untuk klasifikasi Known.</Card.Description>
                  </div>
                  <EnrollModal camOnline={status.camOnline} onEnrolled={refreshData} />
                </Card.Header>
                <Card.Content>
                  {faces.length === 0 ? (
                    <p className="py-6 text-center text-sm text-muted">
                      Belum ada wajah terdaftar. Klik &ldquo;Daftarkan Wajah&rdquo; untuk memulai.
                    </p>
                  ) : (
                    <div className="grid grid-cols-1 gap-4 sm:grid-cols-2 md:grid-cols-3 lg:grid-cols-4">
                      {faces.map((face) => (
                        <Card key={face.id} className="border border-border bg-surface-secondary p-3">
                          <div className="flex items-center gap-3">
                            <img
                              alt={face.name}
                              className="size-14 rounded-lg border border-border object-cover"
                              src={face.photoUrl}
                            />
                            <div className="min-w-0 flex-1">
                              <p className="truncate font-semibold text-foreground">{face.name}</p>
                              <p className="text-xs text-muted">{formatTimestamp(face.createdAt)}</p>
                            </div>
                            <Button
                              aria-label={`Hapus wajah ${face.name}`}
                              isIconOnly
                              size="sm"
                              variant="danger-soft"
                              onPress={() => handleDeleteFace(face.id)}
                            >
                              <Trash2 aria-hidden="true" className="size-4" />
                            </Button>
                          </div>
                        </Card>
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
              <p className="text-xs text-muted">
                {previewEvent ? `${formatTimestamp(previewEvent.createdAt)} · Skor ${previewEvent.score.toFixed(3)}` : ""}
              </p>
            </Modal.Header>
            <Modal.Body>
              {previewEvent ? (
                <img
                  alt={`Tangkapan kamera saat terdeteksi ${previewEvent.label}`}
                  className="w-full rounded-lg border border-border object-contain"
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
    </div>
  );
}
