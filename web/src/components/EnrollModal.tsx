import {
  Alert,
  Button,
  Description,
  FieldError,
  Form,
  Input,
  Label,
  Modal,
  Spinner,
  TextField,
} from "@heroui/react";
import { Camera, Upload, UserPlus } from "lucide-react";
import { useState } from "react";
import { api } from "../api";

interface EnrollModalProps {
  camOnline: boolean;
  onEnrolled: () => void;
}

export function EnrollModal({ camOnline, onEnrolled }: EnrollModalProps) {
  const [isOpen, setIsOpen] = useState(false);
  const [name, setName] = useState("");
  const [source, setSource] = useState<"snapshot" | "upload">("snapshot");
  const [file, setFile] = useState<File | null>(null);
  const [touchedName, setTouchedName] = useState(false);
  const [error, setError] = useState("");
  const [isSubmitting, setIsSubmitting] = useState(false);

  const isNameInvalid = touchedName && name.trim().length < 2;

  const resetForm = () => {
    setName("");
    setFile(null);
    setTouchedName(false);
    setError("");
  };

  const handleSubmit = async (e: React.FormEvent<HTMLFormElement>) => {
    e.preventDefault();
    setTouchedName(true);
    if (name.trim().length < 2) {
      setError("Nama penghuni minimal 2 karakter.");
      return;
    }
    if (source === "upload" && !file) {
      setError("Pilih file foto wajah terlebih dahulu.");
      return;
    }

    setError("");
    setIsSubmitting(true);
    try {
      const fd = new FormData();
      fd.append("name", name.trim());
      fd.append("source", source);
      if (source === "upload" && file) {
        fd.append("file", file);
      }
      await api.enrollFace(fd);
      resetForm();
      setIsOpen(false);
      onEnrolled();
    } catch (err) {
      setError(err instanceof Error ? err.message : "Gagal mendaftarkan wajah");
    } finally {
      setIsSubmitting(false);
    }
  };

  return (
    <>
      <Button
        size="sm"
        variant="primary"
        onPress={() => {
          resetForm();
          setSource(camOnline ? "snapshot" : "upload");
          setIsOpen(true);
        }}
      >
        <UserPlus aria-hidden="true" className="size-4" />
        Daftarkan Wajah
      </Button>

      <Modal.Backdrop isOpen={isOpen} onOpenChange={setIsOpen}>
        <Modal.Container>
          <Modal.Dialog className="sm:max-w-md">
            <Modal.CloseTrigger />
            <Modal.Header>
              <Modal.Heading>Daftarkan Wajah Penghuni</Modal.Heading>
              <p className="mt-1 text-sm text-muted">
                Ekstrak fitur SFace di server untuk mengenali penghuni terdaftar (Known).
              </p>
            </Modal.Header>

            <Form onSubmit={handleSubmit}>
              <Modal.Body className="flex flex-col gap-4">
                <TextField
                  fullWidth
                  isRequired
                  isInvalid={isNameInvalid}
                  name="name"
                  value={name}
                  onChange={(val) => {
                    setName(val);
                    if (error) setError("");
                  }}
                >
                  <Label>Nama Penghuni</Label>
                  <Input
                    autoComplete="name"
                    placeholder="Contoh: Farrel"
                    variant="secondary"
                    onBlur={() => setTouchedName(true)}
                  />
                  {isNameInvalid ? (
                    <FieldError>Minimal 2 karakter.</FieldError>
                  ) : (
                    <Description>Nama ini akan tampil pada kotak deteksi video dan log akses.</Description>
                  )}
                </TextField>

                <fieldset className="flex flex-col gap-2">
                  <legend className="text-sm font-medium text-foreground">Sumber Foto Wajah</legend>
                  <div className="grid grid-cols-2 gap-2">
                    <Button
                      aria-pressed={source === "snapshot"}
                      isDisabled={!camOnline}
                      size="sm"
                      type="button"
                      variant={source === "snapshot" ? "primary" : "secondary"}
                      onPress={() => setSource("snapshot")}
                    >
                      <Camera aria-hidden="true" className="size-4" />
                      Ambil Live
                    </Button>
                    <Button
                      aria-pressed={source === "upload"}
                      size="sm"
                      type="button"
                      variant={source === "upload" ? "primary" : "secondary"}
                      onPress={() => setSource("upload")}
                    >
                      <Upload aria-hidden="true" className="size-4" />
                      Upload Foto
                    </Button>
                  </div>
                </fieldset>

                {source === "upload" ? (
                  <div className="flex flex-col gap-1.5">
                    <label className="text-sm font-medium text-foreground" htmlFor="face-file">
                      Pilih Foto (JPG/PNG)
                    </label>
                    <input
                      id="face-file"
                      accept="image/jpeg,image/png,image/webp"
                      className="block w-full rounded-xl border border-border bg-field px-3 py-2 text-sm text-field-foreground file:mr-3 file:rounded-lg file:border-0 file:bg-default file:px-3 file:py-1 file:text-xs file:font-medium file:text-default-foreground"
                      type="file"
                      onChange={(e) => {
                        setFile(e.target.files?.[0] ?? null);
                        if (error) setError("");
                      }}
                    />
                    {file ? (
                      <p className="text-xs text-muted">
                        Terpilih: <span className="font-medium text-foreground">{file.name}</span> (
                        {Math.max(1, Math.round(file.size / 1024))} KB)
                      </p>
                    ) : null}
                  </div>
                ) : (
                  <p className="rounded-xl bg-surface-secondary px-3 py-2.5 text-xs text-muted">
                    Mengambil 1 frame aktif langsung dari ESP32-CAM. Pastikan wajah menghadap kamera.
                  </p>
                )}

                {error ? (
                  <div role="alert" aria-live="assertive">
                    <Alert status="danger">
                      <Alert.Indicator />
                      <Alert.Content>
                        <Alert.Title>Pendaftaran Gagal</Alert.Title>
                        <Alert.Description>{error}</Alert.Description>
                      </Alert.Content>
                    </Alert>
                  </div>
                ) : null}
              </Modal.Body>

              <Modal.Footer>
                <Button slot="close" type="button" variant="tertiary">
                  Batal
                </Button>
                <Button isPending={isSubmitting} type="submit" variant="primary">
                  {({ isPending }) => (
                    <>
                      {isPending ? <Spinner color="current" size="sm" /> : null}
                      {isPending ? "Menyimpan..." : "Simpan Wajah"}
                    </>
                  )}
                </Button>
              </Modal.Footer>
            </Form>
          </Modal.Dialog>
        </Modal.Container>
      </Modal.Backdrop>
    </>
  );
}
