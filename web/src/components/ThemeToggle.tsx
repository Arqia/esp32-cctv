import { Button, useTheme } from "@heroui/react";
import { Moon, Sun } from "lucide-react";
import { useEffect } from "react";

const STORAGE_KEY = "heroui-theme";

function getSystemTheme(): "light" | "dark" {
  return window.matchMedia?.("(prefers-color-scheme: dark)").matches ? "dark" : "light";
}

function syncColorSchemeMeta(themeValue: string): void {
  const meta = document.querySelector('meta[name="color-scheme"]');
  if (meta) {
    meta.setAttribute("content", themeValue === "light" || themeValue === "dark" ? themeValue : "light dark");
  }
}

export function ThemeToggle() {
  const { resolvedTheme, setTheme, theme } = useTheme("system");

  useEffect(() => {
    syncColorSchemeMeta(theme);
  }, [theme]);

  useEffect(() => {
    const onStorage = (e: StorageEvent) => {
      if (e.key !== STORAGE_KEY) return;
      const next = e.newValue === "light" || e.newValue === "dark" ? e.newValue : "system";
      setTheme(next);
      syncColorSchemeMeta(next);
    };
    window.addEventListener("storage", onStorage);
    return () => window.removeEventListener("storage", onStorage);
  }, [setTheme]);

  const active = resolvedTheme === "dark" ? "dark" : "light";
  const nextLabel = active === "dark" ? "Aktifkan mode terang" : "Aktifkan mode gelap";

  const handleToggle = () => {
    const target = active === "dark" ? "light" : "dark";
    const sys = getSystemTheme();
    if (target === sys) {
      try {
        localStorage.removeItem(STORAGE_KEY);
      } catch {
        // abaikan jika storage diblokir
      }
      setTheme("system");
      syncColorSchemeMeta("light dark");
    } else {
      setTheme(target);
      syncColorSchemeMeta(target);
    }
  };

  return (
    <Button
      aria-label={nextLabel}
      isIconOnly
      size="sm"
      variant="tertiary"
      onPress={handleToggle}
    >
      {active === "dark" ? (
        <Sun aria-hidden="true" className="size-4" />
      ) : (
        <Moon aria-hidden="true" className="size-4" />
      )}
    </Button>
  );
}
