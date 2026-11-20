import fs from "node:fs";
import path from "node:path";
import { defineConfig, devices } from "@playwright/test";

const venvWin = path.resolve("../server/.venv/Scripts/python.exe");
const venvPosix = path.resolve("../server/.venv/bin/python");
const pythonBin = fs.existsSync(venvWin) ? venvWin : fs.existsSync(venvPosix) ? venvPosix : "python";

const E2E_PORT = 3399;
const BASE_URL = `http://127.0.0.1:${E2E_PORT}`;

export default defineConfig({
  testDir: "./e2e",
  fullyParallel: false,
  workers: 1,
  forbidOnly: !!process.env.CI,
  retries: process.env.CI ? 2 : 0,
  reporter: [["list"], ["html", { open: "never" }]],
  use: {
    baseURL: BASE_URL,
    trace: "on-first-retry",
  },
  projects: [
    {
      name: "chromium",
      use: { ...devices["Desktop Chrome"] },
    },
  ],
  webServer: {
    command: `"${pythonBin}" e2e/test_backend.py ${E2E_PORT}`,
    url: `${BASE_URL}/api/health`,
    reuseExistingServer: false,
    timeout: 30_000,
  },
});
