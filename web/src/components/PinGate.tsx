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
      setError(err instanceof Error ? err.message : "PIN tidak valid");
    } finally {
      setIsSubmitting(false);
    }
  };

  return (
    <main className="flex min-h-screen flex-col items-center justify-center bg-background p-4 text-foreground">
      <div className="mb-4 flex w-full max-w-sm justify-end">
        <ThemeToggle />
      </div>

      <Card className="w-full max-w-sm border border-border bg-surface p-2">
        <Card.Header className="flex flex-col items-start gap-2">
          <div className="flex size-10 items-center justify-center rounded-lg border border-border bg-surface-secondary">
            <ShieldCheck aria-hidden="true" className="size-5 text-foreground" />
          </div>
          <Card.Title className="text-xl font-semibold">IoT Smart CCTV</Card.Title>
          <Card.Description>
            Masukkan PIN akses 6 digit untuk membuka stream kamera dan kendali Pan-Tilt.
          </Card.Description>
        </Card.Header>

        <Card.Content>
          <Form className="flex flex-col gap-4" onSubmit={handleSubmit}>
            <div className="flex flex-col gap-2">
              <Label htmlFor="pin-code">PIN Akses</Label>
              <InputOTP
                id="pin-code"
                name="pin"
                autoComplete="one-time-code"
                inputMode="numeric"
                isInvalid={Boolean(error)}
                maxLength={6}
                pattern={REGEXP_ONLY_DIGITS}
                value={pin}
                onChange={(val) => {
                  setPin(val);
                  if (error) setError("");
                }}
              >
                <InputOTP.Group>
                  <InputOTP.Slot index={0} />
                  <InputOTP.Slot index={1} />
                  <InputOTP.Slot index={2} />
                </InputOTP.Group>
                <InputOTP.Separator />
                <InputOTP.Group>
                  <InputOTP.Slot index={3} />
                  <InputOTP.Slot index={4} />
                  <InputOTP.Slot index={5} />
                </InputOTP.Group>
              </InputOTP>
              <Description>Akses terproteksi melalui tunnel privat fvault.</Description>
            </div>

            {error ? (
              <Alert status="danger">
                <Alert.Indicator />
                <Alert.Content>
                  <Alert.Title>Gagal Masuk</Alert.Title>
                  <Alert.Description>{error}</Alert.Description>
                </Alert.Content>
              </Alert>
            ) : null}

            <Button fullWidth isPending={isSubmitting} type="submit" variant="primary">
              {isSubmitting ? (
                <>
                  <Spinner color="current" size="sm" />
                  Memverifikasi...
                </>
              ) : (
                "Buka Dashboard"
              )}
            </Button>
          </Form>
        </Card.Content>
      </Card>
    </main>
  );
}
