import { expect, test } from "@playwright/test";

test("loads app shell", async ({ page }) => {
  await page.goto("/");
  await expect(page).toHaveTitle(/IoT Smart CCTV/);
  await expect(page.locator("#root")).not.toBeEmpty();
});
