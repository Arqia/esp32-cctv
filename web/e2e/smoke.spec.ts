import { expect, test } from "@playwright/test";

test("loads app shell without runtime errors", async ({ page }) => {
  const errors: string[] = [];
  page.on("pageerror", (err) => errors.push(err.message));

  await page.goto("/");
  await expect(page).toHaveTitle(/IoT Smart CCTV/);
  await expect(page.locator("#root")).not.toBeEmpty();
  await expect(page.getByRole("heading", { level: 1, name: /IoT Smart Door & CCTV/i })).toBeVisible();
  expect(errors).toEqual([]);
});
