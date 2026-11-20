import {
  Alert,
  Button,
  Card,
  Description,
  Form,
  InputOTP,
  Label,
  REGEXP_ONLY_DIGITS,
  Spinner,
} from "@heroui/react";
import { ShieldCheck } from "lucide-react";
import { useState } from "react";
import { api } from "../api";
import { ThemeToggle } from "./ThemeToggle";

interface PinGateProps {
  onSuccess: () => void;
}

export function PinGate({ onSuccess }: PinGateProps) {
  const [pin, setPin] = useState("");
  const [error, setError] = useState("");
  const [isSubmitting, setIsSubmitting] = useState(false);

  const handleSubmit = async (e: React.FormEvent<HTMLFormElement>) => {
    e.preventDefault();
    if (pin.length !== 6) {
      setError("Masukkan 6 digit PIN akses dashboard.");
      return;
    }
    setError("");
    setIsSubmitting(true);
    try {
      await api.login(pin);
      onSuccess();
    } catch (err) {
      setPin("");
      setError(err instanceof Error ? err.message : "PIN tidak valid");
    } finally {
      setIsSubmitting(false);
    }
  };

  return (
    <main className="flex min-h-screen flex-col items-center justify-center bg-background px-4 py-8 text-foreground">
      <div className="flex w-full max-w-md flex-col gap-4">
        <div className="flex items-center justify-between px-1">
          <span className="text-xs font-medium tracking-wide text-muted">Smart Door Security</span>
          <ThemeToggle />
        </div>

        <Card className="w-full gap-5 p-6 sm:p-7">
          <Card.Header className="flex flex-col items-center gap-3 text-center">
            <div className="flex size-12 items-center justify-center rounded-2xl bg-accent-soft text-accent-soft-foreground">
              <ShieldCheck aria-hidden="true" className="size-6" />
            </div>
            <div className="flex flex-col gap-1.5">
              <h1 className="text-xl font-semibold tracking-tight text-foreground">
                IoT Smart Door &amp; CCTV
              </h1>
              <Card.Description className="leading-relaxed">
                Masukkan PIN akses 6 digit untuk membuka live stream CCTV dan kendali Smart Door.
              </Card.Description>
            </div>
          </Card.Header>

          <Card.Content className="gap-0">
            <Form className="flex flex-col gap-5" onSubmit={handleSubmit}>
              <div className="flex flex-col items-center gap-2.5">
                <Label htmlFor="pin-code">PIN Akses Dashboard</Label>
                <InputOTP
                  id="pin-code"
                  name="pin"
                  autoComplete="one-time-code"
                  className="justify-center"
                  inputMode="numeric"
                  isInvalid={Boolean(error)}
                  maxLength={6}
                  pattern={REGEXP_ONLY_DIGITS}
                  value={pin}
                  variant="secondary"
                  onChange={(val) => {
                    setPin(val);
                    if (error) setError("");
                  }}
                >
                  <InputOTP.Group>
                    <InputOTP.Slot className="h-11 w-10 text-base" index={0} />
                    <InputOTP.Slot className="h-11 w-10 text-base" index={1} />
                    <InputOTP.Slot className="h-11 w-10 text-base" index={2} />
                  </InputOTP.Group>
                  <InputOTP.Separator />
                  <InputOTP.Group>
                    <InputOTP.Slot className="h-11 w-10 text-base" index={3} />
                    <InputOTP.Slot className="h-11 w-10 text-base" index={4} />
                    <InputOTP.Slot className="h-11 w-10 text-base" index={5} />
                  </InputOTP.Group>
                </InputOTP>
                <Description className="text-center">
                  Akses terproteksi melalui jaringan privat fvault.
                </Description>
              </div>

              {error ? (
                <div role="alert" aria-live="assertive">
                  <Alert status="danger">
                    <Alert.Indicator />
                    <Alert.Content>
                      <Alert.Title>Gagal Masuk</Alert.Title>
                      <Alert.Description>{error}</Alert.Description>
                    </Alert.Content>
                  </Alert>
                </div>
              ) : null}

              <Button fullWidth isPending={isSubmitting} type="submit" variant="primary">
                {({ isPending }) => (
                  <>
                    {isPending ? <Spinner color="current" size="sm" /> : null}
                    {isPending ? "Memverifikasi..." : "Buka Dashboard"}
                  </>
                )}
              </Button>
            </Form>
          </Card.Content>
        </Card>
      </div>
    </main>
  );
}
