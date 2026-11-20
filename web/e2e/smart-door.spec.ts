import { expect, type Page, test } from "@playwright/test";

// Valid 1x1 PNG image bytes for real OpenCV decode during upload E2E testing.
const TINY_PNG_BUFFER = Buffer.from(
  "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGP4z8AAAAMBAQDJ/pLvAAAAAElFTkSuQmCC",
  "base64"
);

async function loginWithPin(page: Page, pin = "123456") {
  await page.goto("/");
  const pinInput = page.locator("#pin-code");
  await expect(pinInput).toBeVisible();
  await pinInput.fill(pin);
  await page.getByRole("button", { name: "Buka Dashboard" }).click();
  await expect(page.getByText("Kendali Smart Door")).toBeVisible();
}

test.describe("Smart Door & CCTV E2E", () => {
  test("authenticates via PIN gate, rejects invalid PIN, and logs out cleanly", async ({ page }) => {
    const pageErrors: string[] = [];
    page.on("pageerror", (err) => pageErrors.push(err.message));

    await page.goto("/");
    await expect(page.getByText(/live stream CCTV dan kendali Smart Door/i)).toBeVisible();

    const pinInput = page.locator("#pin-code");
    await pinInput.fill("000000");
    await page.getByRole("button", { name: "Buka Dashboard" }).click();
    await expect(page.getByRole("alert")).toContainText(/PIN salah|Gagal Masuk/i);
    await expect(pinInput).toHaveValue("");

    await pinInput.fill("123456");
    await page.getByRole("button", { name: "Buka Dashboard" }).click();
    await expect(page.getByText("Kendali Smart Door")).toBeVisible();

    await page.getByRole("button", { name: "Keluar dari dashboard" }).click();
    await expect(page.locator("#pin-code")).toBeVisible();
    expect(pageErrors).toEqual([]);
  });

  test("controls Smart Door lock, alarm, and flash LED end-to-end", async ({ page }) => {
    const pageErrors: string[] = [];
    page.on("pageerror", (err) => pageErrors.push(err.message));

    await loginWithPin(page);

    await expect(page.getByText("PINTU TERKUNCI")).toBeVisible();
    await expect(page.getByText("LED Merah")).toBeVisible();

    await page.getByRole("button", { name: "Buka Pintu" }).click();
    await expect(page.getByText(/PINTU TERBUKA/)).toBeVisible();
    await expect(page.getByText("LED Hijau")).toBeVisible();
    await expect(page.getByTestId("control-notice")).toContainText("Perintah buka pintu");

    await page.getByRole("button", { name: "Kunci Paksa" }).click();
    await expect(page.getByText("PINTU TERKUNCI")).toBeVisible();
    await expect(page.getByText("LED Merah")).toBeVisible();

    await page.getByRole("button", { name: "Bunyikan Alarm Buzzer" }).click();
    await expect(page.getByText("Alarm Aktif")).toBeVisible();
    await expect(page.getByRole("button", { name: "Matikan Alarm Buzzer" })).toBeVisible();

    await page.getByRole("button", { name: "Matikan Alarm Buzzer" }).click();
    await expect(page.getByText("Alarm Aktif")).toBeHidden();

    const flashSwitch = page.getByRole("switch");
    const flashLabel = page.getByText("Flash LED (GPIO 4)");
    await expect(flashSwitch).not.toBeChecked();
    await flashLabel.click();
    await expect(flashSwitch).toBeChecked();
    await expect(page.getByText("Menyala")).toBeVisible();
    await flashLabel.click();
    await expect(flashSwitch).not.toBeChecked();

    expect(pageErrors).toEqual([]);
  });

  test("validates and updates 6-digit door PIN and handles Telegram test", async ({ page }) => {
    const pageErrors: string[] = [];
    page.on("pageerror", (err) => pageErrors.push(err.message));

    await loginWithPin(page);

    const doorPinField = page.getByLabel("Ubah PIN Pintu Keypad (6 digit)");
    await doorPinField.fill("123");
    await page.getByRole("button", { name: "Simpan" }).click();
    await expect(page.getByText("PIN pintu harus tepat 6 digit angka.")).toBeVisible();

    await doorPinField.fill("654321");
    await page.getByRole("button", { name: "Simpan" }).click();
    await expect(page.getByTestId("control-notice")).toContainText("PIN pintu diperbarui");
    await expect(doorPinField).toHaveValue("");

    await page.getByRole("button", { name: "Tes" }).click();
    await expect(page.getByRole("alert")).toContainText(/Telegram/i);

    expect(pageErrors).toEqual([]);
  });

  test("filters access events and previews event snapshot modal", async ({ page }) => {
    const pageErrors: string[] = [];
    page.on("pageerror", (err) => pageErrors.push(err.message));

    await loginWithPin(page);

    const filterGroup = page.getByRole("group", { name: "Filter jenis event" });
    await expect(page.getByRole("gridcell", { name: "Orang Asing" })).toBeVisible();
    await expect(page.getByRole("gridcell", { name: "Tamu menekan bel" })).toBeVisible();

    const bellFilter = filterGroup.getByRole("button", { name: "Bell" });
    await bellFilter.click();
    await expect(bellFilter).toHaveAttribute("aria-pressed", "true");
    await expect(page.getByRole("gridcell", { name: "Tamu menekan bel" })).toBeVisible();
    await expect(page.getByRole("gridcell", { name: "Orang Asing" })).toHaveCount(0);

    const intruderFilter = filterGroup.getByRole("button", { name: "Intruder" });
    await intruderFilter.click();
    await expect(intruderFilter).toHaveAttribute("aria-pressed", "true");
    await expect(page.getByRole("gridcell", { name: "Orang Asing" })).toBeVisible();

    await page.getByRole("button", { name: "Lihat Foto" }).first().click();
    const dialog = page.getByRole("dialog");
    await expect(dialog).toBeVisible();
    const snapshotImg = dialog.locator("img");
    await expect(snapshotImg).toBeVisible();
    await expect
      .poll(async () => snapshotImg.evaluate((el: HTMLImageElement) => el.naturalWidth))
      .toBeGreaterThan(0);

    await dialog.getByRole("button", { name: "Tutup" }).click();
    await expect(dialog).toBeHidden();
    expect(pageErrors).toEqual([]);
  });

  test("enrolls a new resident face and confirms deletion via AlertDialog", async ({ page }) => {
    const pageErrors: string[] = [];
    page.on("pageerror", (err) => pageErrors.push(err.message));

    await loginWithPin(page);

    await page.getByRole("tab", { name: /Penghuni/ }).click();
    await page.getByRole("button", { name: "Daftarkan Wajah" }).click();

    const modal = page.getByRole("dialog");
    await expect(modal).toBeVisible();

    // Validation check for short name
    await modal.getByLabel(/Nama Penghuni/).fill("A");
    await modal.getByRole("button", { name: "Simpan Wajah" }).click();
    await expect(modal.getByText("Minimal 2 karakter.")).toBeVisible();

    // Valid upload enrollment
    await modal.getByLabel(/Nama Penghuni/).fill("Budi");
    await modal.locator("#face-file").setInputFiles({
      name: "budi.png",
      mimeType: "image/png",
      buffer: TINY_PNG_BUFFER,
    });
    await expect(modal.getByText("budi.png")).toBeVisible();
    await modal.getByRole("button", { name: "Simpan Wajah" }).click();
    await expect(modal).toBeHidden();

    // Verify face card and thumbnail loaded
    await expect(page.getByText("Budi")).toBeVisible();
    const thumb = page.locator('img[alt="Budi"]');
    await expect(thumb).toBeVisible();
    await expect
      .poll(async () => thumb.evaluate((el: HTMLImageElement) => el.naturalWidth))
      .toBeGreaterThan(0);

    // Delete with AlertDialog confirmation
    await page.getByRole("button", { name: "Hapus wajah Budi" }).click();
    const confirmDialog = page.getByRole("alertdialog");
    await expect(confirmDialog).toBeVisible();
    await expect(confirmDialog).toContainText("Hapus Wajah Penghuni?");
    await confirmDialog.getByRole("button", { name: "Hapus Permanen" }).click();
    await expect(confirmDialog).toBeHidden();
    await expect(page.getByText("Budi")).toHaveCount(0);

    expect(pageErrors).toEqual([]);
  });

  test("supports custom theme in light & dark mode, responsive mobile layout, and screenshots", async ({
    page,
  }) => {
    const pageErrors: string[] = [];
    page.on("pageerror", (err) => pageErrors.push(err.message));

    await page.emulateMedia({ colorScheme: "light" });
    await page.goto("/");
    await page.screenshot({ path: "test-results/pingate-light.png", fullPage: true });
    await page.getByRole("button", { name: "Aktifkan mode gelap" }).click();
    await page.waitForTimeout(200);
    await page.screenshot({ path: "test-results/pingate-dark.png", fullPage: true });
    await page.getByRole("button", { name: "Aktifkan mode terang" }).click();
    await page.waitForTimeout(200);

    await loginWithPin(page);
    await page.screenshot({ path: "test-results/desktop-light.png", fullPage: true });

    // Toggle to Dark Mode
    await page.getByRole("button", { name: "Aktifkan mode gelap" }).click();
    await expect(page.locator("html")).toHaveAttribute("data-theme", "dark");
    await page.screenshot({ path: "test-results/desktop-dark.png", fullPage: true });

    // Toggle back to Light Mode and verify mobile viewport (390x844) has no horizontal overflow
    await page.getByRole("button", { name: "Aktifkan mode terang" }).click();
    await expect(page.locator("html")).not.toHaveAttribute("data-theme", "dark");
    await page.setViewportSize({ width: 390, height: 844 });
    // Wait for HeroUI theme color transitions to settle before screenshot
    await page.waitForTimeout(250);
    const overflow = await page.evaluate(
      () => document.documentElement.scrollWidth > document.documentElement.clientWidth
    );
    expect(overflow).toBe(false);
    await page.screenshot({ path: "test-results/mobile-light.png", fullPage: true });

    expect(pageErrors).toEqual([]);
  });
});
