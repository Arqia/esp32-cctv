import { Spinner } from "@heroui/react";
import { useCallback, useEffect, useState } from "react";
import { api } from "./api";
import { Dashboard } from "./components/Dashboard";
import { PinGate } from "./components/PinGate";

export function App() {
  const [authenticated, setAuthenticated] = useState<boolean | null>(null);

  const checkSession = useCallback(async () => {
    try {
      const res = await api.authMe();
      setAuthenticated(res.authenticated);
    } catch {
      setAuthenticated(false);
    }
  }, []);

  useEffect(() => {
    checkSession();
  }, [checkSession]);

  if (authenticated === null) {
    return (
      <main className="flex min-h-screen items-center justify-center bg-background text-foreground">
        <Spinner aria-label="Memuat status sesi" size="lg" />
      </main>
    );
  }

  return authenticated ? (
    <Dashboard onLogout={() => setAuthenticated(false)} />
  ) : (
    <PinGate onSuccess={() => setAuthenticated(true)} />
  );
}

export default App;
